#pragma once

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace local_chat::detail {

using File = std::unique_ptr<FILE, decltype(&std::fclose)>;

// Rejects non-local paths and pins each validated path component against
// replacement until all native opens have completed.
class ModelFiles {
public:
    explicit ModelFiles(const std::filesystem::path & path);
    ~ModelFiles();
    ModelFiles(const ModelFiles &) = delete;
    ModelFiles & operator=(const ModelFiles &) = delete;
    File open() const;

private:
    void pin(const std::filesystem::path &, bool directory);
    std::wstring volume_root_;
    std::vector<void *> handles_;
};

} // namespace local_chat::detail
