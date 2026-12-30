#include "storage/status.h"

// Status and StatusCode definitions; Result<T> is all in status.h.

namespace graphstore::storage {

std::string_view codeName(StatusCode code) {
    switch (code) {
        case StatusCode::Ok: return "Ok";
        case StatusCode::IoError: return "IoError";
        case StatusCode::Corruption: return "Corruption";
        case StatusCode::OutOfRange: return "OutOfRange";
        case StatusCode::PoolFull: return "PoolFull";
        case StatusCode::InvalidArgument: return "InvalidArgument";
        case StatusCode::RecordTooLarge: return "RecordTooLarge";
        case StatusCode::NotAGraphStoreFile: return "NotAGraphStoreFile";
        case StatusCode::UnsupportedFormat: return "UnsupportedFormat";
        case StatusCode::NeedsRecovery: return "NeedsRecovery";
        case StatusCode::NotFound: return "NotFound";
        case StatusCode::Conflict: return "Conflict";
    }
    return "Unknown";
}

Status Status::okStatus() {
    return Status(StatusCode::Ok, std::string());
}

Status::Status(StatusCode code, std::string message)
    : code_(code), message_(std::move(message)) {}

bool Status::ok() const {
    return code_ == StatusCode::Ok;
}

StatusCode Status::code() const {
    return code_;
}

const std::string& Status::message() const {
    return message_;
}

}  // namespace graphstore::storage
