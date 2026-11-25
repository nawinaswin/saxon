#pragma once

#include <string>
#include <vector>
#include <cstdint>
#include <memory>
#include <optional>
#include <chrono>
#include <mutex>
#include <sqlite3.h>

namespace saxon {

struct TranscriptionEntry {
    int64_t id = -1;
    std::string timestamp;
    int64_t duration_ms = 0;
    std::string model;
    std::string language;
    std::string text;
    std::string metadata;
    // Empty when no audio was kept for this entry.
    std::string audio_path;
};

class TranscriptionStore {
public:
    explicit TranscriptionStore(const std::string& db_path);
    ~TranscriptionStore();

    bool initialize();

    // Returns the new row id, or -1 on failure.
    int64_t saveTranscription(const TranscriptionEntry& entry);
    std::vector<TranscriptionEntry> listHistory(int limit = 50, int offset = 0) const;
    std::vector<TranscriptionEntry> searchHistory(const std::string& query, int limit = 50) const;
    std::optional<TranscriptionEntry> getTranscription(int64_t id) const;
    bool deleteTranscription(int64_t id);
    bool clearHistory();

    // Keep only entries newer than the cutoff, or only the newest max_entries.
    int pruneOldEntries(int retention_days);
    int pruneToCount(int max_entries);

    int countEntries() const;
    int countEntriesWithAudio() const;

    // Audio is written beside the database, so deleting or pruning an entry
    // removes its file and leaves nothing behind.
    bool saveAudio(int64_t id, const std::vector<int16_t>& samples, int sample_rate);
    std::vector<uint8_t> loadAudio(int64_t id) const;
    std::string audioDirectory() const { return audio_dir_; }

private:
    // Every helper below assumes the caller already holds mutex_. Public
    // methods take the lock once; none of these lock again.
    bool execute(const std::string& sql) const;
    bool hasColumn(const std::string& name) const;
    void addAudioColumn();
    void removeAudioFile(const std::string& path) const;
    bool deleteRow(int64_t id);
    bool clearRows();
    std::vector<int64_t> idsOlderThan(int retention_days) const;
    std::vector<int64_t> idsBeyondCount(int max_entries) const;
    std::vector<int64_t> queryIds(const std::string& sql) const;
    std::vector<std::string> allAudioPaths() const;
    int deleteIds(const std::vector<int64_t>& ids);
    int countWhere(const std::string& condition) const;

    std::string db_path_;
    std::string audio_dir_;
    mutable sqlite3* db_ = nullptr;
    mutable std::mutex mutex_;
};

}
