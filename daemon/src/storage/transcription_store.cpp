#include "storage/transcription_store.h"
#include "audio/audio_file.h"
#include <sqlite3.h>
#include <ctime>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iomanip>

namespace saxon {

namespace {

constexpr const char* kSelectColumns =
    "SELECT id, timestamp, duration_ms, model, language, text, metadata, audio_path ";
// Entries saved in the same second must still page in a stable order.
constexpr const char* kOrderNewestFirst = "ORDER BY timestamp DESC, id DESC ";

void readEntry(sqlite3_stmt* stmt, TranscriptionEntry& entry) {
    entry.id = sqlite3_column_int64(stmt, 0);
    entry.timestamp = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
    entry.duration_ms = sqlite3_column_int64(stmt, 2);
    entry.model = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 3));
    entry.language = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4));
    entry.text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 5));
    entry.metadata = sqlite3_column_text(stmt, 6)
                         ? reinterpret_cast<const char*>(sqlite3_column_text(stmt, 6))
                         : "";
    entry.audio_path = sqlite3_column_text(stmt, 7)
                           ? reinterpret_cast<const char*>(sqlite3_column_text(stmt, 7))
                           : "";
}

} // namespace

TranscriptionStore::TranscriptionStore(const std::string& db_path) : db_path_(db_path) {
    // Audio lives beside the database so one directory holds all history.
    std::filesystem::path db(db_path_);
    auto parent = db.has_parent_path() ? db.parent_path() : std::filesystem::path(".");
    audio_dir_ = (parent / "audio").string();
}

TranscriptionStore::~TranscriptionStore() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

bool TranscriptionStore::initialize() {
    std::lock_guard<std::mutex> lock(mutex_);

    if (sqlite3_open(db_path_.c_str(), &db_) != SQLITE_OK) {
        if (db_) sqlite3_close(db_);
        db_ = nullptr;
        return false;
    }
    sqlite3_stmt* version_query = nullptr;
    if (sqlite3_prepare_v2(db_, "PRAGMA user_version", -1, &version_query, nullptr) != SQLITE_OK) return false;
    const bool readable = sqlite3_step(version_query) == SQLITE_ROW;
    const int version = readable ? sqlite3_column_int(version_query, 0) : -1;
    sqlite3_finalize(version_query);
    if (version < 0 || version > 1 || !execute("BEGIN IMMEDIATE")) return false;

    const char* schema = R"(
        CREATE TABLE IF NOT EXISTS transcriptions (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            timestamp TEXT NOT NULL,
            duration_ms INTEGER DEFAULT 0,
            model TEXT,
            language TEXT,
            text TEXT NOT NULL,
            metadata TEXT,
            audio_path TEXT
        );
        CREATE INDEX IF NOT EXISTS idx_timestamp ON transcriptions(timestamp);
        CREATE INDEX IF NOT EXISTS idx_text ON transcriptions(text);
    )";

    if (!execute(schema)) {
        execute("ROLLBACK");
        return false;
    }

    // Databases created before playback existed have no audio column.
    if ((!hasColumn("audio_path") && !execute("ALTER TABLE transcriptions ADD COLUMN audio_path TEXT")) ||
        !execute("PRAGMA user_version = 1") || !execute("COMMIT")) {
        execute("ROLLBACK");
        return false;
    }
    return true;
}

bool TranscriptionStore::hasColumn(const std::string& name) const {
    if (!db_) return false;
    const char* sql = "SELECT 1 FROM pragma_table_info('transcriptions') WHERE name = ? LIMIT 1";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, name.c_str(), -1, SQLITE_STATIC);
    bool found = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return found;
}

void TranscriptionStore::addAudioColumn() {
    if (hasColumn("audio_path")) return;
    execute("ALTER TABLE transcriptions ADD COLUMN audio_path TEXT");
}

int64_t TranscriptionStore::saveTranscription(const TranscriptionEntry& entry) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return -1;

    const char* sql = "INSERT INTO transcriptions (timestamp, duration_ms, model, language, text, metadata) "
                      "VALUES (?, ?, ?, ?, ?, ?)";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return -1;
    }

    auto now = std::time(nullptr);
    std::stringstream ss;
    ss << std::put_time(std::gmtime(&now), "%Y-%m-%dT%H:%M:%SZ");
    std::string timestamp = entry.timestamp.empty() ? ss.str() : entry.timestamp;

    sqlite3_bind_text(stmt, 1, timestamp.c_str(), -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, entry.duration_ms);
    sqlite3_bind_text(stmt, 3, entry.model.c_str(), -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 4, entry.language.c_str(), -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 5, entry.text.c_str(), -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 6, entry.metadata.c_str(), -1, SQLITE_STATIC);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    if (!ok) return -1;

    return sqlite3_last_insert_rowid(db_);
}

std::vector<TranscriptionEntry> TranscriptionStore::listHistory(int limit, int offset) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<TranscriptionEntry> results;
    if (!db_) return results;

    const std::string sql = std::string(kSelectColumns) + "FROM transcriptions " +
                            kOrderNewestFirst + "LIMIT ? OFFSET ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return results;
    }

    sqlite3_bind_int(stmt, 1, limit);
    sqlite3_bind_int(stmt, 2, offset);

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        TranscriptionEntry entry;
        readEntry(stmt, entry);
        results.push_back(entry);
    }

    sqlite3_finalize(stmt);
    return results;
}

std::vector<TranscriptionEntry> TranscriptionStore::searchHistory(const std::string& query, int limit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<TranscriptionEntry> results;
    if (!db_ || query.empty()) return results;

    const std::string sql = std::string(kSelectColumns) + "FROM transcriptions "
                            "WHERE text LIKE ? " + kOrderNewestFirst + "LIMIT ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return results;
    }

    std::string pattern = "%" + query + "%";
    sqlite3_bind_text(stmt, 1, pattern.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, limit);

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        TranscriptionEntry entry;
        readEntry(stmt, entry);
        results.push_back(entry);
    }

    sqlite3_finalize(stmt);
    return results;
}

std::optional<TranscriptionEntry> TranscriptionStore::getTranscription(int64_t id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return std::nullopt;

    const std::string sql = std::string(kSelectColumns) + "FROM transcriptions WHERE id = ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }

    sqlite3_bind_int64(stmt, 1, id);
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        TranscriptionEntry entry;
        readEntry(stmt, entry);
        sqlite3_finalize(stmt);
        return entry;
    }

    sqlite3_finalize(stmt);
    return std::nullopt;
}

void TranscriptionStore::removeAudioFile(const std::string& path) const {
    if (path.empty()) return;
    std::error_code error;
    std::filesystem::remove(path, error);
}

std::vector<int64_t> TranscriptionStore::queryIds(const std::string& sql) const {
    std::vector<int64_t> ids;
    if (!db_) return ids;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return ids;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        ids.push_back(sqlite3_column_int64(stmt, 0));
    }
    sqlite3_finalize(stmt);
    return ids;
}

std::vector<int64_t> TranscriptionStore::idsOlderThan(int retention_days) const {
    char sql[256];
    snprintf(sql, sizeof(sql),
             "SELECT id FROM transcriptions "
             "WHERE datetime(timestamp) < datetime('now', '-%d days')",
             retention_days);
    return queryIds(sql);
}

std::vector<int64_t> TranscriptionStore::idsBeyondCount(int max_entries) const {
    // Rows past the limit are the ones the history list would never show.
    char sql[256];
    snprintf(sql, sizeof(sql),
             "SELECT id FROM transcriptions ORDER BY timestamp DESC, id DESC LIMIT -1 OFFSET %d",
             max_entries);
    return queryIds(sql);
}

std::vector<std::string> TranscriptionStore::allAudioPaths() const {
    std::vector<std::string> paths;
    if (!db_) return paths;
    const char* sql = "SELECT audio_path FROM transcriptions WHERE audio_path IS NOT NULL";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return paths;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (sqlite3_column_text(stmt, 0)) {
            paths.emplace_back(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
        }
    }
    sqlite3_finalize(stmt);
    return paths;
}

int TranscriptionStore::deleteIds(const std::vector<int64_t>& ids) {
    int removed = 0;
    for (int64_t id : ids) {
        if (deleteRow(id)) ++removed;
    }
    return removed;
}

bool TranscriptionStore::deleteRow(int64_t id) {
    if (!db_) return false;

    // Read the audio path before the row disappears, so the file goes with it.
    std::string audio_path;
    const char* select = "SELECT audio_path FROM transcriptions WHERE id = ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, select, -1, &stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, id);
        if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_text(stmt, 0)) {
            audio_path = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        }
        sqlite3_finalize(stmt);
    }

    const char* sql = "DELETE FROM transcriptions WHERE id = ?";
    stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }

    sqlite3_bind_int64(stmt, 1, id);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);

    if (ok) removeAudioFile(audio_path);
    return ok;
}

bool TranscriptionStore::deleteTranscription(int64_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return deleteRow(id);
}

bool TranscriptionStore::clearRows() {
    if (!db_) return false;
    for (const auto& path : allAudioPaths()) {
        removeAudioFile(path);
    }
    return execute("DELETE FROM transcriptions");
}

bool TranscriptionStore::clearHistory() {
    std::lock_guard<std::mutex> lock(mutex_);
    return clearRows();
}

int TranscriptionStore::pruneOldEntries(int retention_days) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || retention_days < 0) return 0;
    return deleteIds(idsOlderThan(retention_days));
}

int TranscriptionStore::pruneToCount(int max_entries) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || max_entries < 0) return 0;

    if (max_entries == 0) {
        int removed = countWhere("");
        clearRows();
        return removed;
    }
    return deleteIds(idsBeyondCount(max_entries));
}

int TranscriptionStore::countWhere(const std::string& condition) const {
    if (!db_) return 0;
    const std::string sql = "SELECT COUNT(*) FROM transcriptions " + condition;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return 0;
    }
    int count = sqlite3_step(stmt) == SQLITE_ROW ? sqlite3_column_int(stmt, 0) : 0;
    sqlite3_finalize(stmt);
    return count;
}

int TranscriptionStore::countEntries() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return countWhere("");
}

int TranscriptionStore::countEntriesWithAudio() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return countWhere("WHERE audio_path IS NOT NULL");
}

bool TranscriptionStore::saveAudio(int64_t id, const std::vector<int16_t>& samples, int sample_rate) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || id <= 0 || samples.empty() || sample_rate <= 0) return false;

    std::error_code error;
    std::filesystem::create_directories(audio_dir_, error);
    if (error) return false;

    std::filesystem::path path = std::filesystem::path(audio_dir_) / (std::to_string(id) + ".wav");
    std::vector<uint8_t> wav = encodeWav(samples, sample_rate);

    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file.is_open()) return false;
        file.write(reinterpret_cast<const char*>(wav.data()), static_cast<std::streamsize>(wav.size()));
        if (!file.good()) return false;
    }

    const char* sql = "UPDATE transcriptions SET audio_path = ? WHERE id = ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        removeAudioFile(path.string());
        return false;
    }
    sqlite3_bind_text(stmt, 1, path.string().c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, id);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);

    if (!ok) {
        removeAudioFile(path.string());
        return false;
    }
    return true;
}

std::vector<uint8_t> TranscriptionStore::loadAudio(int64_t id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return {};

    std::string path;
    const char* sql = "SELECT audio_path FROM transcriptions WHERE id = ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return {};
    }
    sqlite3_bind_int64(stmt, 1, id);
    if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_text(stmt, 0)) {
        path = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
    }
    sqlite3_finalize(stmt);

    if (path.empty()) return {};

    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) return {};
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
}

bool TranscriptionStore::execute(const std::string& sql) const {
    if (!db_) return false;
    char* err = nullptr;
    int rc = sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &err);
    if (err) {
        sqlite3_free(err);
        return false;
    }
    return rc == SQLITE_OK;
}

}
