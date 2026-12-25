#ifndef GRAPHSTORE_STORAGE_STATUS_H
#define GRAPHSTORE_STORAGE_STATUS_H

#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace graphstore::storage {

enum class StatusCode {
    Ok,
    IoError,
    Corruption,
    OutOfRange,
    PoolFull,
    InvalidArgument,
    RecordTooLarge,
    NotAGraphStoreFile,
    UnsupportedFormat,
    NeedsRecovery,
};

// post: returns the enumerator spelling of code, such as "Corruption"
std::string_view codeName(StatusCode code);

// Errors are values: no storage function throws for an expected failure.
// std::expected would fit but is C++23, so this is the Status/StatusOr shape
// used by LevelDB and Abseil.
class [[nodiscard]] Status {
public:
    // post: returns a status whose ok() is true and whose message is empty
    static Status okStatus();

    // post: a status with the given code; a DiskManager or other file error
    //       starts its message with the file path it concerns
    Status(StatusCode code, std::string message);

    bool ok() const;
    StatusCode code() const;
    const std::string& message() const;

private:
    StatusCode code_;
    std::string message_;
};

// Holds either a value or the non-ok Status that explains why there is none.
template <typename T>
class [[nodiscard]] Result {
public:
    Result(T value) : state_(std::move(value)) {}

    // pre: !status.ok(); an ok status is stored as InvalidArgument so a
    //      Result never reports failure with an ok status
    Result(Status status)
        : state_(status.ok() ? Status(StatusCode::InvalidArgument,
                                      "Result built from an ok status with no value")
                             : std::move(status)) {}

    bool ok() const { return std::holds_alternative<T>(state_); }

    // pre: ok()
    T& value() & { return std::get<T>(state_); }
    const T& value() const& { return std::get<T>(state_); }
    T&& value() && { return std::get<T>(std::move(state_)); }

    // post: Ok when a value is held, otherwise the stored error
    Status status() const {
        return ok() ? Status::okStatus() : std::get<Status>(state_);
    }

private:
    std::variant<T, Status> state_;
};

}  // namespace graphstore::storage

#endif
