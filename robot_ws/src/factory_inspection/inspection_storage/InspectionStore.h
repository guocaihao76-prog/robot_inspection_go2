#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace inspection {

struct RawSample {
    std::string modality;
    std::string file_id;
    std::int64_t sampled_at_ns = 0;
};

struct Observation {
    std::string task_id;
    std::string point_id;
    std::string window_id;
    std::int64_t opened_at_ns = 0;
    std::int64_t closed_at_ns = 0;
    std::string analysis_summary;
    std::vector<RawSample> raw_samples;
};

enum class StoreCode {
    Ok,
    AlreadySaved,
    NotFound,
    Conflict,
    InvalidInput,
    NotOpen,
    Busy,
    DatabaseError
};

struct StoreStatus {
    StoreStatus(StoreCode result, int error = 0) : code(result), sqlite_code(error) {}
    StoreCode code;
    int sqlite_code;
};

class InspectionStore {
public:
    InspectionStore();
    ~InspectionStore();
    InspectionStore(const InspectionStore&) = delete;
    InspectionStore& operator=(const InspectionStore&) = delete;

    StoreStatus Open(const std::string& database_path);
    StoreStatus SaveObservation(const Observation& observation);
    StoreStatus FindByWindow(const std::string& window_id, Observation& result);
    StoreStatus FindByPoint(const std::string& point_id, int limit, std::vector<Observation>& results);

private:
    struct Connection;
    std::unique_ptr<Connection> connection_;
};

}  // namespace inspection
