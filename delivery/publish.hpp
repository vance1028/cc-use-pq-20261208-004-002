#pragma once
#include <filesystem>

namespace handoff {

namespace fs = std::filesystem;

// Publishes a directory tree atomically: files are written inside
// "<destination>.incomplete", then the reservation is renamed to the final
// destination. Existing destinations and pending reservations are rejected.
class Publication {
public:
    explicit Publication(fs::path final_path);
    Publication(const Publication&) = delete;
    Publication& operator=(const Publication&) = delete;
    ~Publication();

    const fs::path& path() const noexcept { return path_; }
    void commit();

private:
    fs::path destination_;
    fs::path path_;
    bool published_{};
};

void verify_new_destination(const fs::path& path);

}  // namespace handoff
