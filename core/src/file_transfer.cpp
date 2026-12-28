#include "remotedeck/core/file_transfer.h"

#include <algorithm>
#include <array>
#include <cctype>

namespace remotedeck {

namespace {

constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime  = 1099511628211ULL;

uint64_t UpdateFnv64(uint64_t hash, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        hash ^= data[i];
        hash *= kFnvPrime;
    }
    return hash;
}

bool IsWindowsReservedName(std::string name) {
    const auto dot = name.find('.');
    if (dot != std::string::npos) {
        name.resize(dot);
    }
    for (char& c : name) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    if (name == "CON" || name == "PRN" || name == "AUX" || name == "NUL") return true;
    if ((name.rfind("COM", 0) == 0 || name.rfind("LPT", 0) == 0) &&
        name.size() == 4 && name[3] >= '1' && name[3] <= '9') {
        return true;
    }
    return false;
}

} // namespace

FileTransferEngine::~FileTransferEngine() {
    std::lock_guard lk(mu_);
    recv_sessions_.clear();
    send_sessions_.clear();
}

std::optional<std::filesystem::path> FileTransferEngine::ResolveSafeReceivePath(
    const std::filesystem::path& root_dir,
    const std::string& relative_path) {
    // Reject empty paths and NTFS Alternate Data Streams (':')
    if (relative_path.empty() || relative_path.find(':') != std::string::npos) {
        return std::nullopt;
    }

    std::filesystem::path rel(relative_path);
    if (rel.is_absolute() || rel.has_root_name() || rel.has_root_directory()) {
        return std::nullopt;
    }
    for (const auto& part : rel) {
        const std::string s = part.string();
        if (s == ".." || IsWindowsReservedName(s)) {
            return std::nullopt;
        }
    }

    std::error_code ec;
    const auto canon_root = std::filesystem::weakly_canonical(root_dir, ec);
    if (ec) return std::nullopt;

    const auto candidate = std::filesystem::weakly_canonical(canon_root / rel, ec);
    if (ec) return std::nullopt;

    // Ensure candidate path stays strictly inside canon_root
    auto root_it = canon_root.begin();
    auto cand_it = candidate.begin();
    for (; root_it != canon_root.end(); ++root_it, ++cand_it) {
        if (cand_it == candidate.end() || *cand_it != *root_it) {
            return std::nullopt;
        }
    }
    if (candidate == canon_root) return std::nullopt;
    return candidate;
}

uint64_t FileTransferEngine::ComputeFileChecksum(const std::filesystem::path& file_path) {
    std::ifstream ifs(file_path, std::ios::binary);
    if (!ifs) return 0;
    uint64_t hash = kFnvOffset;
    std::array<uint8_t, 65536> buf{};
    while (ifs) {
        ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const auto n = ifs.gcount();
        if (n > 0) {
            hash = UpdateFnv64(hash, buf.data(), static_cast<size_t>(n));
        }
    }
    return hash;
}

bool FileTransferEngine::BeginReceive(const std::string& transfer_id,
                                      const std::filesystem::path& root_dir,
                                      const std::string& relative_path,
                                      uint64_t total_bytes,
                                      uint64_t& out_resume_offset) {
    out_resume_offset = 0;
    std::error_code ec;
    std::filesystem::create_directories(root_dir, ec);

    const auto safe_target = ResolveSafeReceivePath(root_dir, relative_path);
    if (!safe_target) return false;

    // Pre-flight free disk space check
    const auto sp = std::filesystem::space(root_dir, ec);
    if (!ec && sp.available < total_bytes) {
        return false;
    }

    std::filesystem::create_directories(safe_target->parent_path(), ec);
    std::filesystem::path part_path = *safe_target;
    part_path += ".rdpart";

    uint64_t existing_size = 0;
    if (std::filesystem::exists(part_path, ec)) {
        const auto sz = std::filesystem::file_size(part_path, ec);
        if (!ec && sz <= total_bytes) {
            existing_size = sz;
        }
    }

    RecvSession sess;
    sess.final_path = *safe_target;
    sess.part_path = part_path;
    sess.relative_path = relative_path;
    sess.total_bytes = total_bytes;
    sess.received_bytes = existing_size;

    const auto open_mode = existing_size > 0
        ? (std::ios::binary | std::ios::in | std::ios::out)
        : (std::ios::binary | std::ios::out | std::ios::trunc);
    sess.stream.open(part_path, open_mode);
    if (!sess.stream.is_open()) return false;

    out_resume_offset = existing_size;
    std::lock_guard lk(mu_);
    recv_sessions_[transfer_id] = std::move(sess);
    return true;
}

bool FileTransferEngine::WriteChunk(const std::string& transfer_id, uint64_t offset, std::span<const uint8_t> data) {
    std::lock_guard lk(mu_);
    auto it = recv_sessions_.find(transfer_id);
    if (it == recv_sessions_.end() || !it->second.stream.is_open()) return false;

    auto& sess = it->second;
    // SECURITY FIX #13: Enforce strict contiguous write order so skipped holes cannot fake completion
    if (offset != sess.received_bytes || offset + data.size() > sess.total_bytes) {
        return false;
    }

    sess.stream.seekp(static_cast<std::streamoff>(offset), std::ios::beg);
    sess.stream.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!sess.stream.good()) return false;

    sess.received_bytes += data.size();
    return true;
}

bool FileTransferEngine::CommitReceive(const std::string& transfer_id, uint64_t expected_checksum) {
    std::filesystem::path part_path;
    std::filesystem::path final_path;
    {
        std::lock_guard lk(mu_);
        auto it = recv_sessions_.find(transfer_id);
        if (it == recv_sessions_.end()) return false;
        it->second.stream.flush();
        it->second.stream.close();
        if (it->second.received_bytes < it->second.total_bytes) return false;
        part_path = it->second.part_path;
        final_path = it->second.final_path;
        recv_sessions_.erase(it);
    }

    if (expected_checksum != 0) {
        const uint64_t actual = ComputeFileChecksum(part_path);
        if (actual != expected_checksum) {
            std::error_code ec;
            std::filesystem::remove(part_path, ec);
            return false;
        }
    }

    std::error_code ec;
    std::filesystem::rename(part_path, final_path, ec);
    return !ec;
}

void FileTransferEngine::CancelTransfer(const std::string& transfer_id) {
    std::lock_guard lk(mu_);
    recv_sessions_.erase(transfer_id);
    send_sessions_.erase(transfer_id);
}

bool FileTransferEngine::BeginSend(const std::string& transfer_id,
                                   const std::filesystem::path& source_file,
                                   uint64_t start_offset) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(source_file, ec)) return false;
    const uint64_t total = std::filesystem::file_size(source_file, ec);
    if (ec || start_offset > total) return false;

    SendSession sess;
    sess.source_path = source_file;
    sess.total_bytes = total;
    sess.sent_bytes = start_offset;
    sess.stream.open(source_file, std::ios::binary);
    if (!sess.stream.is_open()) return false;
    if (start_offset > 0) {
        sess.stream.seekg(static_cast<std::streamoff>(start_offset), std::ios::beg);
    }

    std::lock_guard lk(mu_);
    send_sessions_[transfer_id] = std::move(sess);
    return true;
}

bool FileTransferEngine::ReadNextChunk(const std::string& transfer_id,
                                       std::vector<uint8_t>& out_chunk,
                                       uint64_t& out_offset,
                                       bool& out_eof,
                                       uint32_t max_chunk_bytes) {
    std::lock_guard lk(mu_);
    auto it = send_sessions_.find(transfer_id);
    if (it == send_sessions_.end() || !it->second.stream.is_open()) return false;

    auto& sess = it->second;
    out_offset = sess.sent_bytes;
    const uint32_t budget = std::min(max_chunk_bytes, RecommendedChunkBytes());
    out_chunk.resize(budget);

    sess.stream.read(reinterpret_cast<char*>(out_chunk.data()), static_cast<std::streamsize>(budget));
    const auto n = static_cast<size_t>(std::max<std::streamsize>(0, sess.stream.gcount()));
    out_chunk.resize(n);
    sess.sent_bytes += n;
    out_eof = (sess.sent_bytes >= sess.total_bytes || n == 0);
    if (out_eof) {
        send_sessions_.erase(it);
    }
    return true;
}

std::optional<FileTransferProgress> FileTransferEngine::GetProgress(const std::string& transfer_id) const {
    std::lock_guard lk(mu_);
    if (auto it = recv_sessions_.find(transfer_id); it != recv_sessions_.end()) {
        return FileTransferProgress{
            transfer_id, it->second.relative_path,
            it->second.received_bytes, it->second.total_bytes,
            0, it->second.received_bytes >= it->second.total_bytes};
    }
    if (auto it = send_sessions_.find(transfer_id); it != send_sessions_.end()) {
        return FileTransferProgress{
            transfer_id, it->second.source_path.filename().string(),
            it->second.sent_bytes, it->second.total_bytes,
            0, it->second.sent_bytes >= it->second.total_bytes};
    }
    return std::nullopt;
}

} // namespace remotedeck
