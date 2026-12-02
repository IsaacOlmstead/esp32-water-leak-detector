#pragma once

#include <array>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace file_safety {

inline std::string readBounded(const std::filesystem::path& file,
                               std::size_t maximumBytes,
                               const std::string& description) {
    std::ifstream input(file, std::ios::binary);
    if (!input) {
        throw std::runtime_error("cannot open " + description + ": " +
                                 file.string());
    }

    std::string contents;
    std::array<char, 512> buffer{};
    std::string failure;
    while (true) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = input.gcount();
        if (count > 0) {
            const auto bytesRead = static_cast<std::size_t>(count);
            if (bytesRead > maximumBytes - contents.size()) {
                failure = description + " exceeds the size limit: " +
                          file.string();
                break;
            }
            contents.append(buffer.data(), bytesRead);
        }
        if (input.bad()) {
            failure = "cannot read " + description + ": " + file.string();
            break;
        }
        if (input.eof()) {
            break;
        }
        if (input.fail()) {
            failure = "cannot read " + description + ": " + file.string();
            break;
        }
    }

    input.clear();
    input.close();
    if (input.fail() && failure.empty()) {
        failure = "cannot close " + description + ": " + file.string();
    }
    if (!failure.empty()) {
        throw std::runtime_error(failure);
    }
    return contents;
}

inline std::error_code replaceFile(const std::filesystem::path& source,
                                   const std::filesystem::path& destination) {
#ifdef _WIN32
    if (!MoveFileExW(source.c_str(), destination.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return {static_cast<int>(GetLastError()), std::system_category()};
    }
    return {};
#else
    std::error_code error;
    std::filesystem::rename(source, destination, error);
    return error;
#endif
}

inline void writeAtomically(const std::filesystem::path& destination,
                            const std::string& contents,
                            const std::string& description) {
    if (!destination.parent_path().empty()) {
        std::error_code directoryError;
        std::filesystem::create_directories(destination.parent_path(),
                                            directoryError);
        if (directoryError) {
            throw std::runtime_error("cannot create " + description +
                                     " directory: " +
                                     directoryError.message());
        }
    }

    std::filesystem::path temporary = destination;
    temporary += ".tmp";
    std::string failure;
    bool temporaryOpened = false;
    {
        std::ofstream output(temporary,
                             std::ios::binary | std::ios::out |
                                 std::ios::trunc);
        if (!output) {
            failure = "cannot open temporary " + description + ": " +
                      temporary.string();
        } else {
            temporaryOpened = true;
            if (contents.size() >
                static_cast<std::size_t>(
                    std::numeric_limits<std::streamsize>::max())) {
                failure = description + " is too large to write";
            } else {
                output.write(contents.data(),
                             static_cast<std::streamsize>(contents.size()));
                if (!output) {
                    failure = "failed while writing temporary " + description +
                              ": " + temporary.string();
                }
            }
            if (failure.empty()) {
                output.flush();
                if (!output) {
                    failure = "failed while flushing temporary " + description +
                              ": " + temporary.string();
                }
            }
            output.close();
            if (!output) {
                if (failure.empty()) {
                    failure = "failed while closing temporary " + description +
                              ": " + temporary.string();
                } else {
                    failure += "; temporary " + description +
                               " also failed to close";
                }
            }
        }
    }

    if (failure.empty()) {
        const std::error_code renameError =
            replaceFile(temporary, destination);
        if (renameError) {
            failure = "cannot replace " + description + ": " +
                      renameError.message();
        }
    }
    if (!failure.empty()) {
        if (temporaryOpened) {
            std::error_code cleanupError;
            std::filesystem::remove(temporary, cleanupError);
            if (cleanupError) {
                failure += "; cannot remove temporary file: " +
                           cleanupError.message();
            }
        }
        throw std::runtime_error(failure);
    }
}

}  // namespace file_safety
