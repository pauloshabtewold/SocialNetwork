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
    UnsupportedFormat
};

std::string_view codeName(StatusCode code);

class [[nodiscard]] Status {
public:
    static Status okStatus();
    Status(StatusCode code, std::string message);

    bool ok() const;
    StatusCode code() const;
    const std::string& message() const;

private:
    StatusCode code_;
    std::string message_;
};

template <typename T>
class [[nodiscard]] Result {
public:
    Result(T value) : state_(std::move(value)) {}
    Result(Status status) : state_(std::move(status)) {}

    bool ok() const { return std::holds_alternative<T>(state_); }
    T& value() & { return std::get<T>(state_); }
    T&& value() && { return std::get<T>(std::move(state_)); }
    Status status() const {
        if (ok()) {
            return Status::okStatus();
        }
        return std::get<Status>(state_);
    }

private:
    std::variant<T, Status> state_;
};

}  // namespace graphstore::storage

#endif
