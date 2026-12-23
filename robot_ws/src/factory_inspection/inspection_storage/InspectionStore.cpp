#include "InspectionStore.h"

#include "Sqlite3Client.h"
#include <algorithm>
#include <mutex>
#include <utility>

namespace inspection {
namespace {

struct SqlError {
    int code;
};

void Check(int code)
{
    if (code != SQLITE_OK) throw SqlError{code};
}

StoreStatus SqlFailure(const SqlError& error)
{
    const int primary = error.code & 0xff;
    return {primary == SQLITE_BUSY || primary == SQLITE_LOCKED
                ? StoreCode::Busy : StoreCode::DatabaseError, error.code};
}

class Statement {
public:
    Statement(Sqlite3Client& database, const char* sql)
    {
        sqlite3_stmt* statement = nullptr;
        const int code = database.Prepare(sql, &statement);
        statement_.reset(statement);
        Check(code);
    }

    void Bind(int field, const std::string& value)
    {
        Check(sqlite3_bind_text64(statement_.get(), field, value.c_str(), value.size(),
                                  SQLITE_TRANSIENT, SQLITE_UTF8));
    }

    void Bind(int field, std::int64_t value)
    {
        Check(sqlite3_bind_int64(statement_.get(), field, value));
    }

    bool ReadRow()
    {
        const int code = sqlite3_step(statement_.get());
        if (code == SQLITE_ROW) return true;
        if (code == SQLITE_DONE) return false;
        throw SqlError{code};
    }

    void Reset() { Check(sqlite3_reset(statement_.get())); }

    bool HasValue(int column) const { return sqlite3_column_type(statement_.get(), column) != SQLITE_NULL; }

    std::int64_t Integer(int column) const { return sqlite3_column_int64(statement_.get(), column); }

    std::string Text(int column) const
    {
        const auto* value = sqlite3_column_text(statement_.get(), column);
        if (!value) throw SqlError{SQLITE_CORRUPT};
        return std::string(reinterpret_cast<const char*>(value),
                           sqlite3_column_bytes(statement_.get(), column));
    }

private:
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement_{nullptr, sqlite3_finalize};
};

void RunSql(Sqlite3Client& database, const char* sql)
{
    Statement statement(database, sql);
    while (statement.ReadRow()) {}
}

class WriteTransaction {
public:
    explicit WriteTransaction(Sqlite3Client& database) : database_(database)
    {
        RunSql(database_, "BEGIN IMMEDIATE");
    }

    ~WriteTransaction()
    {
        if (!committed_) database_.RollbackTransaction();
    }

    void Commit()
    {
        RunSql(database_, "COMMIT");
        committed_ = true;
    }

private:
    Sqlite3Client& database_;
    bool committed_ = false;
};

void CreateSchema(Sqlite3Client& database)
{
    WriteTransaction transaction(database);
    RunSql(database,
           "CREATE TABLE IF NOT EXISTS inspection_observations ("
           "window_id TEXT PRIMARY KEY NOT NULL, task_id TEXT NOT NULL, point_id TEXT NOT NULL, "
           "opened_at_ns INTEGER NOT NULL, closed_at_ns INTEGER NOT NULL, "
           "analysis_summary TEXT NOT NULL, CHECK (closed_at_ns >= opened_at_ns))");
    RunSql(database,
           "CREATE INDEX IF NOT EXISTS inspection_observations_point_time "
           "ON inspection_observations (point_id, closed_at_ns DESC, window_id)");
    RunSql(database,
           "CREATE TABLE IF NOT EXISTS inspection_raw_samples ("
           "window_id TEXT NOT NULL REFERENCES inspection_observations(window_id), "
           "sample_order INTEGER NOT NULL, modality TEXT NOT NULL, file_id TEXT NOT NULL, "
           "sampled_at_ns INTEGER NOT NULL, PRIMARY KEY (window_id, sample_order))");
    transaction.Commit();
}

constexpr const char* kByWindow =
    "SELECT o.window_id, o.task_id, o.point_id, o.opened_at_ns, o.closed_at_ns, o.analysis_summary, "
    "s.modality, s.file_id, s.sampled_at_ns, s.sample_order "
    "FROM inspection_observations AS o LEFT JOIN inspection_raw_samples AS s USING (window_id) "
    "WHERE o.window_id = ?1 ORDER BY s.sample_order";

constexpr const char* kByPoint =
    "WITH recent AS (SELECT * FROM inspection_observations WHERE point_id = ?1 "
    "ORDER BY closed_at_ns DESC, window_id LIMIT ?2) "
    "SELECT o.window_id, o.task_id, o.point_id, o.opened_at_ns, o.closed_at_ns, o.analysis_summary, "
    "s.modality, s.file_id, s.sampled_at_ns, s.sample_order "
    "FROM recent AS o LEFT JOIN inspection_raw_samples AS s USING (window_id) "
    "ORDER BY o.closed_at_ns DESC, o.window_id, s.sample_order";

std::vector<Observation> ReadObservations(Statement& query)
{
    std::vector<Observation> observations;
    while (query.ReadRow()) {
        const std::string window_id = query.Text(0);
        if (observations.empty() || observations.back().window_id != window_id) {
            Observation observation;
            observation.window_id = window_id;
            observation.task_id = query.Text(1);
            observation.point_id = query.Text(2);
            observation.opened_at_ns = query.Integer(3);
            observation.closed_at_ns = query.Integer(4);
            observation.analysis_summary = query.Text(5);
            observations.push_back(std::move(observation));
        }
        if (query.HasValue(9)) {
            RawSample sample;
            sample.modality = query.Text(6);
            sample.file_id = query.Text(7);
            sample.sampled_at_ns = query.Integer(8);
            observations.back().raw_samples.push_back(std::move(sample));
        }
    }
    return observations;
}

std::vector<Observation> SelectWindow(Sqlite3Client& database, const std::string& window_id)
{
    Statement query(database, kByWindow);
    query.Bind(1, window_id);
    return ReadObservations(query);
}

bool SameObservation(const Observation& stored, const Observation& incoming)
{
    return stored.task_id == incoming.task_id && stored.point_id == incoming.point_id &&
           stored.opened_at_ns == incoming.opened_at_ns && stored.closed_at_ns == incoming.closed_at_ns &&
           stored.analysis_summary == incoming.analysis_summary &&
           stored.raw_samples.size() == incoming.raw_samples.size() &&
           std::equal(stored.raw_samples.begin(), stored.raw_samples.end(), incoming.raw_samples.begin(),
                      [](const RawSample& lhs, const RawSample& rhs) {
                          return lhs.modality == rhs.modality && lhs.file_id == rhs.file_id &&
                                 lhs.sampled_at_ns == rhs.sampled_at_ns;
                      });
}

void InsertObservation(Sqlite3Client& database, const Observation& observation)
{
    {
        Statement insert(database,
                         "INSERT INTO inspection_observations "
                         "(window_id, task_id, point_id, opened_at_ns, closed_at_ns, analysis_summary) "
                         "VALUES (?1, ?2, ?3, ?4, ?5, ?6)");
        insert.Bind(1, observation.window_id);
        insert.Bind(2, observation.task_id);
        insert.Bind(3, observation.point_id);
        insert.Bind(4, observation.opened_at_ns);
        insert.Bind(5, observation.closed_at_ns);
        insert.Bind(6, observation.analysis_summary);
        insert.ReadRow();
    }

    if (observation.raw_samples.empty()) return;
    Statement index(database,
                    "INSERT INTO inspection_raw_samples "
                    "(window_id, sample_order, modality, file_id, sampled_at_ns) "
                    "VALUES (?1, ?2, ?3, ?4, ?5)");
    index.Bind(1, observation.window_id);
    std::int64_t order = 0;
    for (const auto& sample : observation.raw_samples) {
        index.Bind(2, order++);
        index.Bind(3, sample.modality);
        index.Bind(4, sample.file_id);
        index.Bind(5, sample.sampled_at_ns);
        index.ReadRow();
        index.Reset();
    }
}

}  // namespace

struct InspectionStore::Connection {
    Sqlite3Client database;
    std::mutex mutex;
};

InspectionStore::InspectionStore() : connection_(new Connection) {}
InspectionStore::~InspectionStore() = default;

StoreStatus InspectionStore::Open(const std::string& database_path)
{
    std::lock_guard<std::mutex> lock(connection_->mutex);
    auto& database = connection_->database;
    if (database.IsConnected() || database_path.empty() || database_path.find('\0') != std::string::npos)
        return {StoreCode::InvalidInput};
    if (database.Connect({{"host", database_path}}) != 0) return {StoreCode::DatabaseError};
    try {
        RunSql(database, "PRAGMA busy_timeout = 200");
        RunSql(database, "PRAGMA foreign_keys = ON");
        CreateSchema(database);
        return {StoreCode::Ok};
    } catch (const SqlError& error) {
        database.Close();
        return SqlFailure(error);
    }
}

StoreStatus InspectionStore::SaveObservation(const Observation& observation)
{
    if (observation.task_id.empty() || observation.point_id.empty() || observation.window_id.empty() ||
        observation.closed_at_ns < observation.opened_at_ns ||
        std::any_of(observation.raw_samples.begin(), observation.raw_samples.end(),
                    [](const RawSample& sample) { return sample.modality.empty() || sample.file_id.empty(); }))
        return {StoreCode::InvalidInput};

    std::lock_guard<std::mutex> lock(connection_->mutex);
    auto& database = connection_->database;
    if (!database.IsConnected()) return {StoreCode::NotOpen};
    try {
        WriteTransaction transaction(database);
        const auto existing = SelectWindow(database, observation.window_id);
        if (!existing.empty()) {
            return {SameObservation(existing.front(), observation) ? StoreCode::AlreadySaved
                                                                    : StoreCode::Conflict};
        }
        InsertObservation(database, observation);
        transaction.Commit();
        return {StoreCode::Ok};
    } catch (const SqlError& error) {
        return SqlFailure(error);
    }
}

StoreStatus InspectionStore::FindByWindow(const std::string& window_id, Observation& result)
{
    if (window_id.empty()) return {StoreCode::InvalidInput};
    std::lock_guard<std::mutex> lock(connection_->mutex);
    auto& database = connection_->database;
    if (!database.IsConnected()) return {StoreCode::NotOpen};
    try {
        auto observations = SelectWindow(database, window_id);
        if (observations.empty()) return {StoreCode::NotFound};
        result = std::move(observations.front());
        return {StoreCode::Ok};
    } catch (const SqlError& error) {
        return SqlFailure(error);
    }
}

StoreStatus InspectionStore::FindByPoint(const std::string& point_id, int limit,
                                        std::vector<Observation>& results)
{
    if (point_id.empty() || limit <= 0) return {StoreCode::InvalidInput};
    std::lock_guard<std::mutex> lock(connection_->mutex);
    auto& database = connection_->database;
    if (!database.IsConnected()) return {StoreCode::NotOpen};
    try {
        Statement query(database, kByPoint);
        query.Bind(1, point_id);
        query.Bind(2, limit);
        results = ReadObservations(query);
        return {StoreCode::Ok};
    } catch (const SqlError& error) {
        return SqlFailure(error);
    }
}

}  // namespace inspection
