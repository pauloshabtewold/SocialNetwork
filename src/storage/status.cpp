#include "status.h"

namespace graphstore::storage {

std::string_view codeName(StatusCode) { return {}; }

Status Status::okStatus() { return Status(StatusCode::Ok, {}); }

Status::Status(StatusCode code, std::string message)
    : code_(code), message_(std::move(message)) {}

bool Status::ok() const { return code_ == StatusCode::Ok; }

StatusCode Status::code() const { return code_; }

const std::string& Status::message() const { return message_; }

}  // namespace graphstore::storage
