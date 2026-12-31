#ifndef GRAPHSTORE_STORAGE_WAL_H
#define GRAPHSTORE_STORAGE_WAL_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "storage/file_util.h"
#include "storage/page.h"
#include "storage/status.h"

namespace graphstore::storage {

// Log sequence number. The log header stores a start LSN (at least 1) and
// record i of the file has LSN start + i, so LSNs keep growing across log
// resets while byte offsets restart. A page LSN equals the LSN of the record
// holding the page's latest image; page LSN 0 means never logged.
using Lsn = std::uint64_t;

// Log file layout (all integers little-endian):
//   header, 32 bytes:
//     [0,8)   magic, the 8 ASCII bytes GRAPHWAL
//     [8,12)  format version u32
//     [12,16) page size u32
//     [16,24) start LSN u64
//     [24,28) reserved, zero
//     [28,32) CRC32 of bytes [0,28)
//   then records, each 32 + count * (8 + 4096) bytes:
//     [0,4)   CRC32 of the record bytes [4, length)
//     [4,8)   length u32
//     [8,16)  LSN u64
//     [16,20) image count u32, 1 to kWalMaxImages
//     [20,24) flags u32: bit 0 kWalRecordMore, any other bit is Corruption;
//             read as zero in a version 1 log, whose reserved bytes were
//             never checked
//     [24,32) reserved, zero
//     then count images: page id u64, then the 4096 page bytes
// One length and one CRC32 cover the whole record, so one record is
// all-or-nothing. A group is the records up to and including the first one
// without kWalRecordMore: a single change is a group of one record, and a
// transaction too large for one record spans several. Only closed groups
// count: open cuts the records of a trailing group that was never closed.
inline constexpr std::size_t kWalHeaderSize = 32;
inline constexpr std::size_t kWalRecordHeaderSize = 32;
inline constexpr std::size_t kWalImageBytes = 8 + kPageSize;
// Design defaults, not measured optima. The largest data change
// (removeFriendship) touches 5 data pages; the largest index change
// (addFriendship at the height cap) touches 15 index pages. A record of
// kWalMaxImages images, 32 + 24 * 4104 bytes, stays under the torn-tail bound
// the log tests rely on.
inline constexpr std::size_t kMaxDataImages = 8;
inline constexpr std::size_t kMaxIndexImages = 16;
inline constexpr std::size_t kWalMaxImages = kMaxDataImages + kMaxIndexImages;
inline constexpr std::string_view kWalMagic = "GRAPHWAL";
// An image id carrying kIndexPageFlag names a page of the index file.
// Version 1 covers flagged ids: they reuse the u64 image id field, and a log
// with no flagged id replays as a data-only log.
// Version 2 adds the record flags. A version 1 binary does not read the
// reserved bytes and would replay half of a group as complete, so the bump
// makes it refuse a version 2 log instead.
inline constexpr std::uint32_t kWalFormatVersion = 2;
inline constexpr std::uint32_t kWalOldestReadableVersion = 1;
// Record flag: more records of this group follow.
inline constexpr std::uint32_t kWalRecordMore = 1;

// post: storePath + ".wal", the log that belongs to the store at storePath
std::string walPathFor(const std::string& storePath);

// post: true when walPath is a regular file longer than its header, so it
//       holds records that a reader of the data file alone would miss; false
//       when it is shorter, not a regular file or absent (lstat ENOENT);
//       IoError "<walPath>: cannot read file status: <reason>" for any other
//       lstat error
Result<bool> logFileHasRecords(const std::string& walPath);

// A full after-image of one page. Redo with full images is idempotent and
// repairs torn pages and zero-filled holes, which byte deltas cannot.
struct PageImage {
    PageId id = 0;
    std::array<std::byte, kPageSize> bytes{};
};

// Closed groups of raw log records read for a follower (readShippable).
struct Shippable {
    // The records from the requested LSN are no longer in this log: a log
    // reset dropped them, so the reader needs a snapshot.
    bool needSnapshot = false;
    // Whole records, exactly as written, CRC32 included.
    std::string bytes;
    // The LSN after the last record in bytes; the requested LSN when bytes is
    // empty.
    Lsn next = 0;
    // The LSN of the last record in bytes; next - 1.
    Lsn last = 0;
};

// Where one record of a shipped batch lies and whether more of its group
// follows.
struct ShippedRecord {
    std::size_t offset = 0;
    std::size_t length = 0;
    bool more = false;
};

// post: the records of bytes in order, read from their length and flags
//       fields only (appendRaw checks the rest); InvalidArgument naming the
//       byte offset when bytes do not split into whole records
Result<std::vector<ShippedRecord>> splitShipped(std::string_view bytes);

// pre: records is what splitShipped returned for bytes, and every record
//      passed WriteAheadLog::checkShipped
// post: the page id of every image of bytes, record by record in order
std::vector<PageId> shippedImageIds(std::string_view bytes,
                                    const std::vector<ShippedRecord>& records);

// An open write-ahead log of page images. Redo only: a transaction buffers
// its changes until commit and no page of an unclosed group reaches the data
// file, so no undo information is kept. Move-only; all state is per instance.
//
// append, flushTo and every getter may be called from several threads: two
// buffer pools can evict dirty pages from two reader threads at once, and
// each eviction may call flushTo. flushTo reports durable only the records
// appended before its sync started. A move must not run while another thread
// uses either log.
class WriteAheadLog {
public:
    // post: path holds a synced header-only log starting at startLsn, created
    //       with O_CREAT | O_EXCL after removing a stale file of that name
    static Status writeFresh(const std::string& path, Lsn startLsn);

    // post: path holds a header-only log starting at startLsn, written as
    //       path + ".tmp" and renamed over path, so path never names a partial
    //       header
    static Status createAtomically(const std::string& path, Lsn startLsn);

    // post: the log at path with every valid record counted. Reading stops at
    //       the first record that is short, has a bad length or image count,
    //       fails its CRC32 or breaks the consecutive LSN rule. When the bytes
    //       from there to the end of the file are no longer than one record of
    //       kWalMaxImages images and hold no valid record with a higher LSN at
    //       a later offset, they are a torn tail: the file is truncated there
    //       and synced, and cutOffset(), tornBytesCut() and recordsCut() say
    //       where and what was cut. Only an unconfirmed record can be torn,
    //       because a write is confirmed only after its record is synced and
    //       the next record is written only after that. Then the records
    //       after the last closing record, a group a crash left open, are
    //       cut and synced too and counted in groupRecordsCut(), so
    //       nextLsn() reuses their LSNs.
    //       Errors: IoError, NotAGraphStoreFile for a short header or wrong
    //       magic, Corruption for a header checksum mismatch, a valid-CRC
    //       record whose image is inconsistent, or a damaged record followed
    //       by a valid record with a higher LSN or by more bytes than one
    //       record holds (the message names the offset, the LSN found or
    //       expected and the byte count from the offset to the end of the
    //       file, and the file is left unchanged, because cutting there would
    //       drop confirmed records), Corruption naming the offset and LSN for
    //       a valid-CRC record with a flag bit other than kWalRecordMore,
    //       UnsupportedFormat for a version other than 1 or 2 or another page
    //       size; every message starts with path.
    static Result<WriteAheadLog> open(const std::string& path);

    WriteAheadLog(const WriteAheadLog&) = delete;
    WriteAheadLog& operator=(const WriteAheadLog&) = delete;
    // post: every field moved; the target keeps its own mutex, because a
    //       std::mutex cannot move
    WriteAheadLog(WriteAheadLog&& other) noexcept;
    WriteAheadLog& operator=(WriteAheadLog&& other) noexcept;
    ~WriteAheadLog() = default;

    // post: apply is called once per record in LSN order with that record's
    //       images; the first non-Ok status from apply or from reading stops
    //       the replay and is returned
    Status replay(const std::function<Status(Lsn, std::span<const PageImage>)>& apply) const;

    // pre: 1 to kWalMaxImages images, each sealed (sealChecksum) with its page
    //      LSN equal to nextLsn()
    // post: the record is written after the last one with kWalRecordMore set
    //       when more is true, and its LSN returned; it is not durable until
    //       flushTo covers it
    Result<Lsn> append(std::span<const PageImage> images, bool more = false);

    // post: the whole closed groups from LSN from on, as written, up to the
    //       last record that is both durable and closes a group; reading
    //       stops at the first group end at or past maxBytes, and at least
    //       one group is returned when one is ready. needSnapshot when from is
    //       below startLsn(); InvalidArgument when from is above nextLsn()
    Result<Shippable> readShippable(Lsn from, std::size_t maxBytes) const;

    // post: record, the bytes of one whole log record as readShippable gives
    //       them, written after the last record once its length, image count,
    //       CRC32, flags, image checksums and page ids are valid and its LSN
    //       is nextLsn(); Corruption or InvalidArgument naming the reason
    //       otherwise, with nothing written. Not durable until flushTo
    Result<Lsn> appendRaw(std::string_view record);

    // pre: records is what splitShipped returned for bytes
    // post: Ok when appendRaw would take every record of bytes in order, the
    //       first at nextLsn() and each next one at the LSN after it; the
    //       error appendRaw would return for the first record it would
    //       refuse otherwise. Writes nothing
    Status checkShipped(std::string_view bytes, const std::vector<ShippedRecord>& records) const;

    // post: Ok once every record up to lsn is on stable storage; a no-op when
    //       lsn <= durableLsn(); InvalidArgument when lsn >= nextLsn()
    Status flushTo(Lsn lsn);

    Lsn startLsn() const;
    // post: the LSN the next appended record gets
    Lsn nextLsn() const;
    // post: every record with an LSN up to this one is durable; startLsn() - 1
    //       when none is
    Lsn durableLsn() const;
    std::uint64_t recordCount() const;
    // post: the end of the last valid record when the log was opened, where a
    //       torn tail was cut
    std::uint64_t cutOffset() const;
    // post: bytes cut from a torn tail when the log was opened
    std::uint64_t tornBytesCut() const;
    // post: 1 when a torn tail was cut at open, else 0; a cut tail holds no
    //       valid later record, so it is at most the one unconfirmed record
    std::uint64_t recordsCut() const;
    // post: the LSN of the last record that closes a group, startLsn() - 1
    //       when none does
    Lsn lastClosedLsn() const;
    // post: records of a trailing open group cut when the log was opened
    std::uint64_t groupRecordsCut() const;
    // post: the header's format version, 1 or 2
    std::uint32_t formatVersion() const;
    const std::string& path() const;

    // post: flushTo calls hook after it has read the LSN it will report
    //       durable and before it syncs, with the mutex released, so the hook
    //       may append; an empty function, the default, means no hook.
    //       Exists so a test can append a record between those two moments;
    //       production code never sets it.
    void setBeforeSyncHook(std::function<void()> hook);

private:
    WriteAheadLog(UniqueFd fd, std::string path, Lsn startLsn);
    Status scanRecords();
    // post: the bytes past the last whole record cut as a torn tail, or the
    //       Corruption that leaves the log unchanged when they are not one
    Status checkTail();
    // pre: mutex_ held; lsn is a record of the file
    // post: the whole record lsn appended to bytes as the file holds it
    Status appendRecordLocked(Lsn lsn, std::string& bytes) const;
    Status cutOpenGroup();
    // pre: mutex_ held; bytes form one valid record
    // post: bytes written at the end and the counters moved past it
    Status writeRecordLocked(std::span<const std::byte> bytes, bool more);
    // pre: mutex_ held
    // post: Ok when record passes every check appendRaw makes for a record
    //       at lsn written at byte offset; the Corruption or InvalidArgument
    //       naming the reason otherwise
    Status checkRawLocked(std::span<const std::byte> record, Lsn lsn, std::uint64_t offset) const;

    UniqueFd fd_;
    std::string path_;
    Lsn startLsn_ = 1;
    Lsn nextLsn_ = 1;
    Lsn durableLsn_ = 0;
    std::uint64_t endOffset_ = kWalHeaderSize;
    std::uint64_t cutOffset_ = kWalHeaderSize;
    std::uint64_t tornBytesCut_ = 0;
    std::uint64_t recordsCut_ = 0;
    Lsn lastClosedLsn_ = 0;
    std::uint64_t closedEndOffset_ = kWalHeaderSize;
    std::uint64_t groupRecordsCut_ = 0;
    std::uint32_t formatVersion_ = kWalFormatVersion;
    // The file offset of every record, by LSN - startLsn_, so readShippable
    // finds a record without a scan.
    std::vector<std::uint64_t> offsets_;
    // Guards every field above except path_, which is fixed after open.
    mutable std::mutex mutex_;
    std::function<void()> beforeSyncHook_;
};

}  // namespace graphstore::storage

#endif
