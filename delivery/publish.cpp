#include "delivery/publish.hpp"

#include <stdexcept>
#include <system_error>

namespace handoff {

void verify_new_destination(const fs::path& path) {
    // symlink_status reports a missing path as file_type::not_found rather
    // than throwing, which is exactly the case we allow.
    if (fs::symlink_status(path).type() != fs::file_type::not_found) {
        throw std::runtime_error("output already exists: " + path.string());
    }
}

Publication::Publication(fs::path final_path) : destination_(std::move(final_path)) {
    if (destination_.filename().empty() || destination_.filename() == "." ||
        destination_.filename() == "..") {
        throw std::runtime_error("output must name a new directory");
    }
    verify_new_destination(destination_);
    path_ = destination_;
    path_ += ".incomplete";
    if (!fs::create_directory(path_)) {
        throw std::runtime_error("another publication is pending: " + path_.string());
    }
}

Publication::~Publication() {
    if (!published_) {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
}

void Publication::commit() {
    verify_new_destination(destination_);
    fs::rename(path_, destination_);
    published_ = true;
}

}  // namespace handoff
