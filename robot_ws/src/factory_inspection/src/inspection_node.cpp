#include "InspectionStore.h"
#include "factory_inspection/action/inspect_point.hpp"
#include "factory_inspection/srv/get_observation.hpp"
#include "nav2_msgs/action/navigate_to_pose.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <utility>

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Inspect = factory_inspection::action::InspectPoint;
using InspectHandle = rclcpp_action::ServerGoalHandle<Inspect>;
using Nav = nav2_msgs::action::NavigateToPose;
using NavHandle = rclcpp_action::ClientGoalHandle<Nav>;
using Lookup = factory_inspection::srv::GetObservation;
using json = nlohmann::json;
using inspection::StoreCode;
namespace fs = std::filesystem;

int64_t wallNanoseconds()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
    std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string idString(const rclcpp_action::GoalUUID & id)
{
  static constexpr char digits[] = "0123456789abcdef";
  std::string text;
  for (unsigned char byte : id) {
    text += digits[byte >> 4];
    text += digits[byte & 15];
  }
  return text;
}

std::string recordJson(const inspection::Observation & record)
{
  json samples = json::array();
  for (const auto & sample : record.raw_samples) {
    samples.push_back({{"modality", sample.modality}, {"fileId", sample.file_id},
      {"sampledAtNs", std::to_string(sample.sampled_at_ns)}});
  }
  return json{{"windowId", record.window_id}, {"taskId", record.task_id},
    {"pointId", record.point_id}, {"openedAtNs", std::to_string(record.opened_at_ns)},
    {"closedAtNs", std::to_string(record.closed_at_ns)},
    {"analysis", json::parse(record.analysis_summary)}, {"rawSamples", samples}}.dump();
}

struct PersistResult {
  std::string observation_json;
  std::string error;
};

class InspectionNode : public rclcpp::Node
{
public:
  InspectionNode() : Node("factory_inspection")
  {
    const auto data_dir = declare_parameter("data_directory", std::string("inspection-data"));
    const auto replay_path = declare_parameter("replay_file", std::string{});
    fs::create_directories(fs::path(data_dir) / "raw");
    data_dir_ = fs::absolute(data_dir);
    if (store_.Open((data_dir_ / "observations.sqlite3").string()).code != StoreCode::Ok) {
      throw std::runtime_error("cannot open inspection database");
    }
    std::ifstream input(replay_path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open inspection replay fixture");
    input >> fixture_;
    if (fixture_.at("provenance") != "synthetic_replay") {
      throw std::runtime_error("invalid inspection fixture provenance");
    }
    nav_ = rclcpp_action::create_client<Nav>(this, "navigate_to_pose");
    action_ = rclcpp_action::create_server<Inspect>(
      this, "inspect_point",
      [this](const rclcpp_action::GoalUUID &, std::shared_ptr<const Inspect::Goal> goal) {
        const auto & pose = goal->pose.pose;
        const bool valid = !goal_ && !nav_pending_ && !goal->task_id.empty() &&
          goal->point_id == fixture_.at("pointId") && goal->device_id == fixture_.at("deviceId") &&
          goal->pose.header.frame_id == "map" && std::isfinite(pose.position.x) &&
          std::isfinite(pose.position.y);
        return valid ? rclcpp_action::GoalResponse::ACCEPT_AND_EXECUTE
                     : rclcpp_action::GoalResponse::REJECT;
      },
      [this](const std::shared_ptr<InspectHandle> & handle) {
        return goal_ == handle ? rclcpp_action::CancelResponse::ACCEPT
                               : rclcpp_action::CancelResponse::REJECT;
      },
      [this](const std::shared_ptr<InspectHandle> & handle) { Start(handle); });
    query_group_ = create_callback_group(rclcpp::CallbackGroupType::MutuallyExclusive);
    lookup_ = create_service<Lookup>(
      "get_observation",
      [this](const std::shared_ptr<Lookup::Request> request,
        std::shared_ptr<Lookup::Response> response) {
        inspection::Observation observation;
        const auto status = store_.FindByWindow(request->window_id, observation);
        response->status = "storage_error";
        if (status.code == StoreCode::Ok) {
          try {
            response->observation_json = recordJson(observation);
            response->status = "ok";
          } catch (const json::exception &) {}
        } else if (status.code == StoreCode::NotFound) {
          response->status = "not_found";
        } else if (status.code == StoreCode::Busy) {
          response->status = "busy";
        }
      }, rclcpp::ServicesQoS(), query_group_);
    timer_ = create_wall_timer(50ms, [this] { Tick(); });
  }

private:
  enum class Phase { Navigating, Arrived, Aligning, Sampling, Saving, Stopping };

  void Stage(const char * stage)
  {
    auto feedback = std::make_shared<Inspect::Feedback>();
    feedback->stage = stage;
    goal_->publish_feedback(feedback);
    RCLCPP_INFO(get_logger(), "task_id=%s window_id=%s stage=%s",
      goal_->get_goal()->task_id.c_str(), run_id_.c_str(), stage);
  }

  void Start(const std::shared_ptr<InspectHandle> & handle)
  {
    goal_ = handle;
    run_id_ = idString(handle->get_goal_id());
    if (!nav_->action_server_is_ready()) {
      Finish("nav2_unavailable");
      return;
    }
    phase_ = Phase::Navigating;
    deadline_ = Clock::now() + 120s;
    nav_pending_ = true;
    Nav::Goal nav_goal;
    nav_goal.pose = handle->get_goal()->pose;
    rclcpp_action::Client<Nav>::SendGoalOptions options;
    const auto run_id = run_id_;
    options.goal_response_callback = [this, run_id](NavHandle::SharedPtr nav_handle) {
      if (!nav_handle) {
        nav_pending_ = false;
        if (goal_ && run_id_ == run_id && phase_ == Phase::Navigating) Finish("nav2_rejected");
        return;
      }
      if (!goal_ || run_id_ != run_id || phase_ == Phase::Stopping) {
        CancelNavigation(nav_handle);
        return;
      }
      nav_handle_ = nav_handle;
    };
    options.result_callback = [this, run_id](const NavHandle::WrappedResult & result) {
      nav_pending_ = false;
      nav_handle_.reset();
      if (!goal_ || run_id_ != run_id || phase_ != Phase::Navigating || goal_->is_canceling()) return;
      if (result.code != rclcpp_action::ResultCode::SUCCEEDED) {
        Finish("navigation_failed");
        return;
      }
      phase_ = Phase::Arrived;
      Stage("arrived");
    };
    try {
      nav_->async_send_goal(nav_goal, options);
      Stage("navigating");
    } catch (const std::exception &) {
      nav_pending_ = false;
      Finish("navigation_dispatch_failed");
    }
  }

  void Stop(const char * reason)
  {
    phase_ = Phase::Stopping;
    stop_reason_ = reason;
    deadline_ = Clock::now() + 5s;
    if (nav_handle_) CancelNavigation(nav_handle_);
  }

  void CancelNavigation(const NavHandle::SharedPtr & handle)
  {
    try {
      nav_->async_cancel_goal(handle);
    } catch (const std::exception & error) {
      RCLCPP_WARN(get_logger(), "Nav2 cancellation: %s", error.what());
    }
  }

  void Tick()
  {
    if (!goal_) return;
    const auto current = Clock::now();
    if (phase_ != Phase::Stopping && goal_->is_canceling()) Stop("canceled");
    switch (phase_) {
      case Phase::Navigating:
        if (current >= deadline_) Stop("navigation_timeout");
        break;
      case Phase::Arrived:
        phase_ = Phase::Aligning;
        deadline_ = current + 750ms;
        Stage("aligning_replay");
        break;
      case Phase::Aligning:
        if (current >= deadline_) {
          phase_ = Phase::Sampling;
          opened_at_ = wallNanoseconds();
          deadline_ = current + 1s;
          Stage("sampling_replay");
        }
        break;
      case Phase::Sampling:
        if (current >= deadline_) BeginSave();
        break;
      case Phase::Saving:
        if (WorkerReady()) {
          const auto result = worker_.get();
          Finish(result.error, result.observation_json);
        }
        break;
      case Phase::Stopping:
        if (WorkerReady()) worker_.get();
        if (!worker_.valid() && (!nav_pending_ || current >= deadline_)) Finish(stop_reason_);
        break;
    }
  }

  bool WorkerReady() const
  {
    return worker_.valid() && worker_.wait_for(0s) == std::future_status::ready;
  }

  void BeginSave()
  {
    phase_ = Phase::Saving;
    Stage("saving");
    auto task = goal_->get_goal();
    const auto window_id = run_id_;
    const auto opened = opened_at_;
    const auto closed = std::max(opened, wallNanoseconds());
    try {
      worker_ = std::async(std::launch::async, [this, task, window_id, opened, closed] {
        try {
          const double peak = fixture_.at("thermal").at("peakC");
          const double threshold = fixture_.at("thermal").at("warningThresholdC");
          const std::string file_id = "raw/" + window_id + ".json";
          const auto destination = data_dir_ / file_id;
          auto temporary = destination;
          temporary += ".tmp";
          {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            output.exceptions(std::ios::badbit | std::ios::failbit);
            output << fixture_.dump(2);
            output.close();
          }
          fs::rename(temporary, destination);
          inspection::Observation observation;
          observation.task_id = task->task_id;
          observation.point_id = task->point_id;
          observation.window_id = window_id;
          observation.opened_at_ns = opened;
          observation.closed_at_ns = closed;
          observation.analysis_summary = json{{"deviceId", task->device_id},
            {"fixtureId", fixture_.at("fixtureId")}, {"provenance", "synthetic_replay"},
            {"replayDataValid", true}, {"peakC", peak},
            {"finding", peak >= threshold ? "fixture_threshold_reached" : "fixture_below_threshold"}}.dump();
          observation.raw_samples.push_back({"sound_light_thermal_replay", file_id, opened});
          const auto payload = recordJson(observation);
          const auto status = store_.SaveObservation(observation);
          if (status.code == StoreCode::Ok || status.code == StoreCode::AlreadySaved) {
            return PersistResult{payload, {}};
          }
          return PersistResult{{}, status.code == StoreCode::Busy ? "storage_busy" : "storage_failed"};
        } catch (const std::exception & error) {
          RCLCPP_ERROR(get_logger(), "window_id=%s replay save failed: %s", window_id.c_str(), error.what());
          return PersistResult{{}, "replay_save_failed"};
        }
      });
    } catch (const std::exception &) {
      Finish("worker_unavailable");
    }
  }

  void Finish(const std::string & reason, const std::string & observation_json = {})
  {
    auto result = std::make_shared<Inspect::Result>();
    result->detail = reason;
    if (goal_->is_canceling()) {
      result->detail = "canceled";
      goal_->canceled(result);
    } else if (reason.empty() && !observation_json.empty()) {
      result->window_id = run_id_;
      result->observation_json = observation_json;
      goal_->succeed(result);
    } else {
      goal_->abort(result);
    }
    goal_.reset();
    run_id_.clear();
  }

  inspection::InspectionStore store_;
  json fixture_;
  fs::path data_dir_;
  rclcpp::CallbackGroup::SharedPtr query_group_;
  rclcpp::Service<Lookup>::SharedPtr lookup_;
  rclcpp::TimerBase::SharedPtr timer_;
  rclcpp_action::Client<Nav>::SharedPtr nav_;
  rclcpp_action::Server<Inspect>::SharedPtr action_;
  std::shared_ptr<InspectHandle> goal_;
  NavHandle::SharedPtr nav_handle_;
  std::string run_id_, stop_reason_;
  Clock::time_point deadline_;
  Phase phase_ = Phase::Navigating;
  int64_t opened_at_ = 0;
  bool nav_pending_ = false;
  std::future<PersistResult> worker_;
};

}  // namespace

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  try {
    auto node = std::make_shared<InspectionNode>();
    rclcpp::executors::MultiThreadedExecutor executor(rclcpp::ExecutorOptions(), 2);
    executor.add_node(node);
    executor.spin();
  } catch (const std::exception & error) {
    RCLCPP_ERROR(rclcpp::get_logger("factory_inspection"), "%s", error.what());
    rclcpp::shutdown();
    return 1;
  }
  rclcpp::shutdown();
  return 0;
}
