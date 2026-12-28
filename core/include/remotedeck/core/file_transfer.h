#pragma once

#include "remotedeck/core/streamer_exports.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace remotedeck {

struct FileTransferProgress {
    std::string transfer_id;
    std::string relative_path;
    uint64_t transferred_bytes = 0;
    uint64_t total_bytes = 0;
    uint64_t checksum_fnv64 = 0;
    bool completed = false;
};

// Cross-platform bidirectional chunked file transfer engine:
//  - Strict path-traversal defense (canonical containment inside receive root)
//  - Pre-flight disk space check & atomic .part -> final rename
//  - Resume offset support + rolling FNV-1a 64-bit checksum
//  - Control-priority QoS yield (throttles background file transfer while mouse/gaming is active)
class REMOTEDECK_API FileTransferEngine {
public:
    static constexpr uint32_t kDefaultChunkBytes = 256 * 1024; // 256 KB

    FileTransferEngine() = default;
    ~FileTransferEngine();

    // Validates and resolves relative_path strictly inside root_dir (blocks "../" escapes).
    static std::optional<std::filesystem::path> ResolveSafeReceivePath(
        const std::filesystem::path& root_dir,
        const std::string& relative_path);

    static uint64_t ComputeFileChecksum(const std::filesystem::path& file_path);

    // ---- Receiver Side ----
    bool BeginReceive(const std::string& transfer_id,
                      const std::filesystem::path& root_dir,
                      const std::string& relative_path,
                      uint64_t total_bytes,
                      uint64_t& out_resume_offset);

    bool WriteChunk(const std::string& transfer_id, uint64_t offset, std::span<const uint8_t> data);

    bool CommitReceive(const std::string& transfer_id, uint64_t expected_checksum);

    void CancelTransfer(const std::string& transfer_id);

    // ---- Sender Side ----
    bool BeginSend(const std::string& transfer_id,
                   const std::filesystem::path& source_file,
                   uint64_t start_offset = 0);

    bool ReadNextChunk(const std::string& transfer_id,
                       std::vector<uint8_t>& out_chunk,
                       uint64_t& out_offset,
                       bool& out_eof,
                       uint32_t max_chunk_bytes = kDefaultChunkBytes);

    // Control-priority QoS: when interactive mouse/gaming traffic is busy, recommend lower pacing
    void SetInteractiveTrafficBusy(bool busy) { interactive_busy_.store(busy, std::memory_order_release); }
    uint32_t RecommendedChunkBytes() const {
        return interactive_busy_.load(std::memory_order_acquire) ? (64 * 1024) : kDefaultChunkBytes;
    }

    std::optional<FileTransferProgress> GetProgress(const std::string& transfer_id) const;

private:
    struct RecvSession {
        std::filesystem::path final_path;
        std::filesystem::path part_path;
        std::string relative_path;
        std::fstream stream;
        uint64_t total_bytes = 0;
        uint64_t received_bytes = 0;
    };

    struct SendSession {
        std::filesystem::path source_path;
        std::ifstream stream;
        uint64_t total_bytes = 0;
        uint64_t sent_bytes = 0;
    };

    mutable std::mutex mu_;
    std::unordered_map<std::string, RecvSession> recv_sessions_;
    std::unordered_map<std::string, SendSession> send_sessions_;
    std::atomic<bool> interactive_busy_{false};
};

} // namespace remotedeck
